//! Elaborates a design and prints its implementation graph as JSON.
//!
//! cargo run -p circus-elab --example dump -- path/to/circus.toml

use std::process::ExitCode;

fn main() -> ExitCode {
    let Some(path) = std::env::args_os().nth(1) else {
        eprintln!("usage: dump <circus.toml>");
        return ExitCode::from(2);
    };
    let graph = circus_elab::load_manifest(&path).and_then(|m| circus_elab::elaborate(&m));
    match graph {
        Ok(g) => {
            println!("{}", serde_json::to_string_pretty(&g).expect("graph serializes"));
            ExitCode::SUCCESS
        }
        Err(e) => {
            eprintln!("error: {e}");
            ExitCode::FAILURE
        }
    }
}
