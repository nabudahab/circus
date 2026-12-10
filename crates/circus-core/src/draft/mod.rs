//! `draft`: a new one-page `.drawio` file laid out from the implementation
//! graph, for one module at one level. The output belongs to the user.

use crate::bind::iface::InterfaceSet;
use crate::diagram::Level;
use crate::graph::ImplGraph;

/// Returns the `.drawio` XML text of a one-page draft of `module` at `level`.
/// `page` names the page. Errors name the missing module and the modules that exist.
pub fn draft(graph: &ImplGraph, module: &str, level: Level, ifaces: &InterfaceSet, page: &str) -> Result<String, String> {
    let _ = (graph, module, level, ifaces, page);
    Err("draft: not implemented yet".into())
}
