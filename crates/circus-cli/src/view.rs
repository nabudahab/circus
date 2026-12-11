//! STUB owned by the view agent: replace this whole file with the real
//! `circus view`. It exists only so this branch compiles; `main.rs` calls
//! `view::run(view::Args)`.

use std::path::PathBuf;

#[derive(clap::Args)]
pub struct Args {
    /// The manifest, circus.toml.
    pub manifest: PathBuf,
    /// A waveform to embed.
    #[arg(long)]
    pub wave: Option<PathBuf>,
    /// The waveform scope of the design top.
    #[arg(long)]
    pub scope: Option<String>,
    /// Show only this page.
    #[arg(long)]
    pub diagram: Option<String>,
    /// The page to write.
    #[arg(long)]
    pub out: Option<PathBuf>,
}

pub fn run(args: Args) -> Result<i32, String> {
    let _ = args;
    Err("view is not part of this build".into())
}
