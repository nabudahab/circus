//! `circus scaffold circus.toml --diagram NAME --out DIR`: start RTL from a
//! system page. Writes SystemVerilog interfaces, module skeletons, the page's
//! module and a testbench template into DIR, refusing if any file exists.

use crate::elab_adapter::{select, Project};
use std::path::PathBuf;

#[derive(clap::Args)]
pub struct Args {
    /// The manifest, circus.toml.
    pub manifest: PathBuf,
    /// The system page to scaffold: its page name, or FILE#PAGE with FILE relative to the
    /// manifest (diagrams/soc.drawio#soc).
    #[arg(long)]
    pub diagram: String,
    /// The directory to write into.
    #[arg(long)]
    pub out: PathBuf,
    /// Rejected: scaffold states structure and reads no waveform.
    #[arg(long, hide = true)]
    pub wave: Option<PathBuf>,
}

pub fn run(args: Args) -> Result<i32, String> {
    if args.wave.is_some() {
        return Err("scaffold states structure and reads no waveform; drop --wave".into());
    }
    let project = Project::load(&args.manifest)?;
    let pages = project.diagrams().map_err(|e| e.join("\n"))?;
    let hits = select(&pages, Some(&args.diagram))?;
    let page = match hits.as_slice() {
        [p] => *p,
        many => {
            let keys: Vec<String> = many.iter().map(|p| p.key()).collect();
            return Err(format!("{} pages are named {}; name one as file#page: {}", many.len(), args.diagram, keys.join(", ")));
        }
    };
    let ifaces = project.interfaces().map_err(|e| e.join("\n"))?;
    // Modules that already exist in the design keep their own source.
    let graph = if project.has_module_sources()? { Some(project.graph()?) } else { None };
    let out = circus_core::scaffold::scaffold(page, &ifaces, graph.as_ref()).map_err(|e| e.join("\n"))?;
    let existing: Vec<String> =
        out.files.iter().map(|f| args.out.join(&f.path)).filter(|p| p.exists()).map(|p| p.display().to_string()).collect();
    if !existing.is_empty() {
        return Err(format!("scaffold writes only new files; these exist: {}", existing.join(", ")));
    }
    std::fs::create_dir_all(&args.out).map_err(|e| format!("{}: {e}", args.out.display()))?;
    for f in &out.files {
        let path = args.out.join(&f.path);
        crate::write_new(&path, &f.text)?;
        println!("{}", path.display());
    }
    for n in &out.notes {
        eprintln!("note: {n}");
    }
    Ok(0)
}
