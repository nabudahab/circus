//! `circus draft|scaffold|check|view`. Each verb lives in its own module.

mod check;
mod draft;
mod elab_adapter;
mod scaffold;

use clap::{Parser, Subcommand};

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
    View {
        #[arg(trailing_var_arg = true, allow_hyphen_values = true, hide = true)]
        args: Vec<String>,
    },
}

fn main() {
    let cli = Cli::parse();
    let result = match cli.verb {
        Verb::Draft(a) => draft::run(a),
        Verb::Scaffold(a) => scaffold::run(a),
        Verb::Check(a) => check::run(a),
        Verb::View { .. } => Err("circus view: not implemented yet".to_string()),
    };
    match result {
        Ok(code) => std::process::exit(code),
        Err(e) => {
            eprintln!("{e}");
            std::process::exit(2);
        }
    }
}
