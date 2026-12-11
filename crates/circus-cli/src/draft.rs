//! `circus draft circus.toml --module NAME --level system|register [--out FILE]`:
//! start a diagram from the RTL. Writes one new `.drawio` file with one page,
//! or prints it when `--out` is left out. Never overwrites a file.

use crate::elab_adapter::Project;
use circus_core::diagram::Level;
use std::path::PathBuf;

#[derive(clap::Args)]
pub struct Args {
    /// The manifest, circus.toml.
    pub manifest: PathBuf,
    /// The module to draw.
    #[arg(long)]
    pub module: String,
    /// What the blocks stand for: system (instances) or register (registers and logic).
    #[arg(long, value_parser = ["system", "register"])]
    pub level: String,
    /// The new .drawio file. Without it the draft goes to standard output.
    #[arg(long)]
    pub out: Option<PathBuf>,
    /// Rejected: a draft states structure and reads no waveform.
    #[arg(long, hide = true)]
    pub wave: Option<PathBuf>,
}

pub fn run(args: Args) -> Result<i32, String> {
    if args.wave.is_some() {
        return Err("draft states structure and reads no waveform; drop --wave".into());
    }
    if let Some(out) = &args.out {
        if out.exists() {
            return Err(format!("{} exists; draft writes only new files", out.display()));
        }
    }
    let level = Level::parse(&args.level).ok_or_else(|| format!("unknown level {}; levels: system, register", args.level))?;
    let project = Project::load(&args.manifest)?;
    let ifaces = project.interfaces().map_err(|e| e.join("\n"))?;
    let graph = project.graph()?;
    let page = match level {
        Level::System => args.module.clone(),
        Level::Register => format!("{}-register", args.module),
    };
    let text = circus_core::draft::draft(&graph, &args.module, level, &ifaces, &page)?;
    match &args.out {
        Some(out) => {
            crate::write_new(out, &text)?;
            eprintln!("wrote {} (page {page}, module {}, level {level})", out.display(), args.module);
        }
        None => print!("{text}"),
    }
    Ok(0)
}
