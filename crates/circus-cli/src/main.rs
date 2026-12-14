//! `circus draft|scaffold|check|run|view`. Each verb lives in its own module.

mod check;
mod draft;
mod elab_adapter;
mod run;
mod scaffold;
mod view;

use clap::{Parser, Subcommand};
use std::io::Write;
use std::path::Path;

#[derive(Parser)]
#[command(name = "circus", version, about = "Compare block diagrams with RTL and trace simulation values on them")]
struct Cli {
    #[command(subcommand)]
    verb: Verb,
}

#[derive(Subcommand)]
enum Verb {
    /// Start a diagram from the RTL: write a new one-page .drawio file.
    #[command(after_help = "Exit status: 0 the draft is written; 2 an input error (nothing is written).")]
    Draft(draft::Args),
    /// Start RTL from a system diagram: write new SystemVerilog files and a testbench template.
    #[command(after_help = "Exit status: 0 the files are written; 2 an input error or an existing file (nothing is written).")]
    Scaffold(scaffold::Args),
    /// Compare diagrams with the RTL and report findings.
    #[command(after_help = "Exit status: 0 no findings; 1 at least one finding; 2 an input error (no report is written).\n\
                            Checks that could not run are listed as \"not checked\" and never count as passed.")]
    Check(check::Args),
    /// Build the testbench with Verilator, run it and write the view of the run.
    #[command(
        after_help = "Exit status: 0 the testbench ran and the page is written; 1 the testbench ended with an error, such as $fatal (the page is written);\n\
                            2 a build or input error, or no waveform (no page is written)."
    )]
    Run(run::Args),
    /// Write a static page that plays a run on the diagrams.
    #[command(after_help = "Exit status: 0 the page is written; 2 an input error (nothing is written).")]
    View(view::Args),
}

/// Writes `text` to a file that must not exist yet.
pub(crate) fn write_new(path: &Path, text: &str) -> Result<(), String> {
    let mut f = std::fs::OpenOptions::new().write(true).create_new(true).open(path).map_err(|e| format!("{}: {e}", path.display()))?;
    f.write_all(text.as_bytes()).map_err(|e| format!("{}: {e}", path.display()))
}

fn main() {
    let cli = Cli::parse();
    let result = match cli.verb {
        Verb::Draft(a) => draft::run(a),
        Verb::Scaffold(a) => scaffold::run(a),
        Verb::Check(a) => check::run(a),
        Verb::Run(a) => run::run(a),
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
