//! `circus draft|scaffold|check|view`. Each verb lives in its own module.

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let verb = args.get(1).map(String::as_str).unwrap_or("");
    let code = match verb {
        "draft" | "scaffold" | "check" | "view" => {
            eprintln!("circus {verb}: not implemented yet");
            2
        }
        _ => {
            eprintln!("usage: circus draft|scaffold|check|view circus.toml [options]");
            2
        }
    };
    std::process::exit(code);
}
