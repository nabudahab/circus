//! Interface type files: interface types (signals with role, direction and
//! width, plus clock and reset roles) and port bundles (which module ports
//! form one instance of a type). Format: `docs/contracts.md`, "Interface
//! type files". A text page declares the same things ([`Declarations`]). Used by `check`, `draft` and `scaffold`.

use crate::graph::Direction;
use serde::Deserialize;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum SignalDir {
    /// Driven by the initiator.
    Out,
    /// Driven by the target.
    In,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Role {
    Data,
    Valid,
    Ready,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Side {
    Initiator,
    Target,
}

impl Side {
    pub fn name(self) -> &'static str {
        match self {
            Side::Initiator => "initiator",
            Side::Target => "target",
        }
    }
    pub fn other(self) -> Side {
        match self {
            Side::Initiator => Side::Target,
            Side::Target => Side::Initiator,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Active {
    Low,
    High,
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct IfaceSignal {
    pub name: String,
    pub role: Role,
    pub dir: SignalDir,
    pub width: u32,
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct InterfaceType {
    pub name: String,
    /// Name of the clock in this interface (an input on both sides).
    pub clock: String,
    /// Name of the reset in this interface (an input on both sides).
    pub reset: String,
    pub reset_active: Active,
    #[serde(rename = "signal")]
    pub signals: Vec<IfaceSignal>,
}

impl InterfaceType {
    pub fn signal(&self, name: &str) -> Option<&IfaceSignal> {
        self.signals.iter().find(|s| s.name == name)
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct BundleDecl {
    /// The module whose ports form the bundle.
    pub module: String,
    /// The bundle name used in diagrams (`u_core.dmem` names bundle `dmem`).
    pub name: String,
    pub interface: String,
    pub side: Side,
    /// Plain ports: each signal is the port `prefix + signal name`. Left out,
    /// the bundle is a SystemVerilog interface port called `name`, whose
    /// members elaborate to ports `name.signal`.
    #[serde(default)]
    pub prefix: Option<String>,
}

impl BundleDecl {
    /// The module port carrying `signal`, for a plain-port bundle.
    pub fn port_for(&self, signal: &str) -> Option<String> {
        self.prefix.as_ref().map(|p| format!("{p}{signal}"))
    }
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
struct FileDoc {
    #[serde(default, rename = "interface")]
    interfaces: Vec<InterfaceType>,
    #[serde(default, rename = "bundle")]
    bundles: Vec<BundleDecl>,
}

/// A port that is one wire, declared by the text of a text page.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WireDecl {
    pub module: String,
    pub name: String,
    pub dir: Direction,
    pub width: u32,
}

/// What one interface file or text page declares.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Declarations {
    /// The file, or `file#page`, for errors.
    pub origin: String,
    pub interfaces: Vec<InterfaceType>,
    pub bundles: Vec<BundleDecl>,
    pub wires: Vec<WireDecl>,
}

/// Every interface type, bundle and wire from the manifest's interface files
/// and its text pages.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct InterfaceSet {
    pub interfaces: BTreeMap<String, InterfaceType>,
    /// Sorted by module, then name.
    pub bundles: Vec<BundleDecl>,
    /// Direction and width by module and port.
    wires: BTreeMap<(String, String), (Direction, u32)>,
}

impl InterfaceSet {
    /// Parses and validates several files, given as `(path, text)` pairs.
    /// Errors name the file and the offending entry.
    pub fn parse<'a>(files: impl IntoIterator<Item = (&'a str, &'a str)>) -> Result<InterfaceSet, Vec<String>> {
        InterfaceSet::build(InterfaceSet::read(files)?)
    }

    /// Parses interface files without joining them.
    pub fn read<'a>(files: impl IntoIterator<Item = (&'a str, &'a str)>) -> Result<Vec<Declarations>, Vec<String>> {
        let mut out = Vec::new();
        let mut errors = Vec::new();
        for (path, text) in files {
            match toml::from_str::<FileDoc>(text) {
                Ok(d) => out.push(Declarations { origin: path.into(), interfaces: d.interfaces, bundles: d.bundles, wires: vec![] }),
                Err(e) => errors.push(format!("{path}: {}", e.to_string().trim_end())),
            }
        }
        if errors.is_empty() {
            Ok(out)
        } else {
            Err(errors)
        }
    }

    /// Joins and validates declarations. Two pages may state the same bundle
    /// or wire; stating it two ways is an error.
    pub fn build(all: Vec<Declarations>) -> Result<InterfaceSet, Vec<String>> {
        let mut set = InterfaceSet::default();
        let mut errors = Vec::new();
        let mut origin: BTreeMap<String, String> = BTreeMap::new();
        let mut port_origin: BTreeMap<(String, String), String> = BTreeMap::new();
        for doc in all {
            let path = doc.origin.as_str();
            for t in doc.interfaces {
                let mut names = BTreeSet::new();
                if t.signals.is_empty() {
                    errors.push(format!("{path}: interface {}: has no signals", t.name));
                }
                for s in &t.signals {
                    if s.width == 0 {
                        errors.push(format!("{path}: interface {}: signal {}: width must be at least 1", t.name, s.name));
                    }
                    if !names.insert(s.name.clone()) || s.name == t.clock || s.name == t.reset {
                        errors.push(format!("{path}: interface {}: signal name {} is used twice", t.name, s.name));
                    }
                }
                if t.clock == t.reset {
                    errors.push(format!("{path}: interface {}: clock and reset have the same name", t.name));
                }
                if let Some(prev) = origin.insert(t.name.clone(), path.to_string()) {
                    errors.push(format!("{path}: interface {} is also declared in {prev}", t.name));
                }
                set.interfaces.insert(t.name.clone(), t);
            }
            for b in doc.bundles {
                if set.bundle(&b.module, &b.name) == Some(&b) {
                    continue;
                }
                if let Some(prev) = port_origin.insert((b.module.clone(), b.name.clone()), path.to_string()) {
                    errors.push(format!("{path}: bundle {}.{} is also declared in {prev}", b.module, b.name));
                }
                set.bundles.push(b);
            }
            for w in doc.wires {
                if set.wire(&w.module, &w.name) == Some((w.dir, w.width)) {
                    continue;
                }
                let key = (w.module.clone(), w.name.clone());
                if let Some(prev) = port_origin.insert(key.clone(), path.to_string()) {
                    errors.push(format!("{path}: port {}.{} is declared another way in {prev}", w.module, w.name));
                }
                set.wires.insert(key, (w.dir, w.width));
            }
        }
        for b in &set.bundles {
            if !set.interfaces.contains_key(&b.interface) {
                let known: Vec<&str> = set.interfaces.keys().map(String::as_str).collect();
                let path = port_origin.get(&(b.module.clone(), b.name.clone())).map(|p| format!("{p}: ")).unwrap_or_default();
                errors.push(format!(
                    "{path}bundle {}.{}: unknown interface {}; declared interfaces: {}",
                    b.module,
                    b.name,
                    b.interface,
                    if known.is_empty() { "none".to_string() } else { known.join(", ") }
                ));
            }
        }
        set.bundles.sort_by(|a, b| (&a.module, &a.name).cmp(&(&b.module, &b.name)));
        if errors.is_empty() {
            Ok(set)
        } else {
            Err(errors)
        }
    }

    pub fn bundle(&self, module: &str, name: &str) -> Option<&BundleDecl> {
        self.bundles.iter().find(|b| b.module == module && b.name == name)
    }

    /// The direction and width a text page states for a port that is one wire.
    pub fn wire(&self, module: &str, name: &str) -> Option<(Direction, u32)> {
        self.wires.get(&(module.to_string(), name.to_string())).copied()
    }

    pub fn bundles_of<'a>(&'a self, module: &'a str) -> impl Iterator<Item = &'a BundleDecl> + 'a {
        self.bundles.iter().filter(move |b| b.module == module)
    }

    pub fn interface_of(&self, b: &BundleDecl) -> &InterfaceType {
        &self.interfaces[&b.interface]
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    pub const MEM: &str = r#"
[[interface]]
name = "mem"
clock = "clk"
reset = "rst_n"
reset_active = "low"
signal = [
  { name = "valid", role = "valid", dir = "out", width = 1 },
  { name = "ready", role = "ready", dir = "in", width = 1 },
  { name = "addr", role = "data", dir = "out", width = 32 },
  { name = "rdata", role = "data", dir = "in", width = 32 },
]

[[bundle]]
module = "core"
name = "dmem"
interface = "mem"
side = "initiator"
prefix = "dmem_"

[[bundle]]
module = "ram"
name = "bus"
interface = "mem"
side = "target"
"#;

    #[test]
    fn parses_types_and_bundles() {
        let set = InterfaceSet::parse([("if/mem.toml", MEM)]).unwrap();
        let mem = &set.interfaces["mem"];
        assert_eq!((mem.clock.as_str(), mem.reset.as_str(), mem.reset_active), ("clk", "rst_n", Active::Low));
        assert_eq!(mem.signal("addr").unwrap().width, 32);
        assert_eq!(set.bundle("core", "dmem").unwrap().port_for("addr").as_deref(), Some("dmem_addr"));
        assert_eq!(set.bundle("ram", "bus").unwrap().prefix, None);
        assert_eq!(set.bundles_of("core").count(), 1);
    }

    #[test]
    fn rejects_unknown_keys_and_interfaces() {
        let e = InterfaceSet::parse([("a.toml", "[[interface]]\nname=\"x\"\nclok=\"clk\"\n")]).unwrap_err();
        assert!(e[0].starts_with("a.toml:") && e[0].contains("clok"), "{e:?}");
        let e = InterfaceSet::parse([("a.toml", "[[bundle]]\nmodule=\"m\"\nname=\"b\"\ninterface=\"nope\"\nside=\"initiator\"\n")])
            .unwrap_err();
        assert!(e[0].contains("unknown interface nope; declared interfaces: none"), "{e:?}");
        let e = InterfaceSet::parse([("a.toml", MEM), ("b.toml", MEM)]).unwrap_err();
        assert!(e.iter().any(|e| e.contains("interface mem is also declared in a.toml")), "{e:?}");
        let bad = MEM.replace("dir = \"in\", width = 1", "dir = \"inout\", width = 1");
        assert!(InterfaceSet::parse([("a.toml", bad.as_str())]).is_err());
    }
}
