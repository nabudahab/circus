#pragma once

// =============================================================================
// MismatchChecker.hpp - Static checker comparing Diagram vs. Elaborated RTL
// =============================================================================
// Requirement #5: Detects every structural disagreement between the user's
// drawn diagram and the actual elaborated SystemVerilog RTL:
//   - Missing or extra submodule instances
//   - Module type mismatches on an instance
//   - Missing or extra top-level ports
//   - Missing, extra, or misrouted wires / interface connections
//   - Interface type mismatches (e.g. diagram says `stream`, RTL uses `axi`)
//   - Bit-width mismatches on signals and pins
//
// Results are sorted deterministically so output order never flickers.
// =============================================================================

#include "core/Types.hpp"
#include <vector>

namespace circus {

// Compares `diagram` against `rtl` and returns a deterministically sorted list
// of Findings (empty vector means diagram and RTL match structurally).
std::vector<Finding> checkDiagramAgainstRtl(const Diagram& diagram,
                                            const RtlDesign& rtl);

} // namespace circus
