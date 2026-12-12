//! The `crossing` rule of both levels: the clocks that launch a value onto a
//! path against the clocks that capture it, bit range by bit range.

use super::Ctx;
use crate::bind::clocks::{clocks_text, compare, full, overlap, Clock, End, Range, Search};
use crate::graph::Direction;
use std::collections::BTreeSet;

pub(crate) enum Crossing {
    /// One clock at both ends.
    Same,
    /// Bits launched by one clock and captured by another.
    Crosses { bits: Vec<Range>, launch: BTreeSet<Clock>, capture: BTreeSet<Clock> },
    /// Why the clocks at the two ends cannot be compared.
    Unknown(String),
    /// No bit has a register at both ends.
    Nothing,
}

/// Compares the two ends of a path in `module`. Both searches begin at the
/// same bits.
pub(crate) fn crossing(ctx: &Ctx, module: &str, launch: &Search, capture: &Search) -> Crossing {
    let c = compare(&launch.ends, &capture.ends);
    if !c.crossing.is_empty() {
        return Crossing::Crosses { bits: c.crossing, launch: c.launch, capture: c.capture };
    }
    if let Some(why) = c.unknown {
        return Crossing::Unknown(why);
    }
    if c.any {
        return Crossing::Same;
    }
    // Nothing in the design launches an input of its top: whether a register
    // that captures it runs on the same clock is not known.
    if module == ctx.graph.top {
        let inputs = ctx.graph.modules[module].ports.iter().filter(|p| p.dir == Direction::In);
        for p in inputs {
            let taken: BTreeSet<Clock> = launch
                .bits_at(&p.name)
                .flat_map(|b| capture.ends.iter().filter(move |e: &&End| overlap(e.bits, b).is_some()))
                .map(|e| e.clock.clone())
                .collect();
            if !taken.is_empty() {
                return Crossing::Unknown(format!(
                    "{} is an input of the design top, so its launch clock is unknown; it is captured on {} with no block of kind sync",
                    p.name,
                    clocks_text(&taken)
                ));
            }
        }
    }
    Crossing::Nothing
}

/// Why the rule does not apply to an edge of `module` that has no register
/// at both ends.
pub(crate) fn nothing_to_compare(ctx: &Ctx, module: &str) -> &'static str {
    if module == ctx.graph.top {
        "no register launches a value onto the edge and captures it within one cycle in the design; what is outside the design top is not compared"
    } else {
        "no register launches a value onto the edge and captures it within one cycle in this module or its children; a module port's clocks are compared on the parent's page"
    }
}

/// `ends` without their bit ranges: for a path whose bits are not mapped.
pub(crate) fn unmapped(mut s: Search) -> Search {
    s.ends.iter_mut().for_each(|e| e.bits = full(None));
    s
}
