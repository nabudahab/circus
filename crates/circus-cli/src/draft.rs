//! `circus draft`.

#[derive(clap::Args)]
pub struct Args {
    /// The manifest, circus.toml.
    pub manifest: std::path::PathBuf,
}

pub fn run(args: Args) -> Result<i32, String> {
    let _ = args;
    Err("circus draft: not implemented yet".into())
}
