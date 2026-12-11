//! The view bundle (`circus-view/2`, see `docs/contracts.md`): what
//! `circus view` embeds in its page for the WebAssembly engine and the viewer.

use serde::{Deserialize, Serialize};

use crate::check::Report;
use crate::diagram::Diagrams;
use crate::graph::ImplGraph;

pub const SCHEMA: &str = "circus-view/2";

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct ViewBundle {
    pub schema: String,
    pub graph: ImplGraph,
    pub diagrams: Diagrams,
    pub check: Report,
    pub manifest: ViewManifest,
}

/// What the page needs from the manifest.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[cfg_attr(feature = "schema", derive(schemars::JsonSchema))]
pub struct ViewManifest {
    /// The design top module.
    pub top: String,
}

impl ViewBundle {
    pub fn new(graph: ImplGraph, diagrams: Diagrams, check: Report, top: &str) -> ViewBundle {
        ViewBundle { schema: SCHEMA.into(), graph, diagrams, check, manifest: ViewManifest { top: top.into() } }
    }
}
