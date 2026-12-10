//! `scaffold`: SystemVerilog interfaces, module skeletons, top wiring and a
//! testbench template from a system page. The output belongs to the user.

use crate::bind::iface::InterfaceSet;
use crate::diagram::Page;
use crate::graph::ImplGraph;

/// One file to write, relative to the output directory.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct GeneratedFile {
    pub path: String,
    pub text: String,
}

/// Generates the files for `page` (a system page). `graph`, when given, is the
/// elaborated design: blocks whose module already exists get no skeleton.
pub fn scaffold(page: &Page, ifaces: &InterfaceSet, graph: Option<&ImplGraph>) -> Result<Vec<GeneratedFile>, Vec<String>> {
    let _ = (page, ifaces, graph);
    Err(vec!["scaffold: not implemented yet".into()])
}
