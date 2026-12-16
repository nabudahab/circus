#pragma once

// =============================================================================
// TestbenchFinder.hpp - Locate testbenches for top-level and internal modules.
// =============================================================================
// Given a module name (e.g. "soc", "alu") or an entire Diagram, finds matching
// SystemVerilog/Verilog, C++ (Verilator), or Python (cocotb) testbenches across
// the design's known RTL sources and nearby project directories.
//
// Search order is strictly deterministic (sorted paths, priority-ordered naming
// conventions) and pure C++20 with no Qt dependencies.
// =============================================================================

#include "core/Types.hpp"

#include <string>
#include <vector>

namespace circus {

struct TestbenchMatch {
    std::string    moduleName;    // Target module name (e.g. "soc", "alu")
    std::string    testbenchName; // Matched module or file stem (e.g. "tb_soc")
    SourceLocation location;      // File path + 1-based line number
    bool           isTopLevel = false;

    bool isValid() const { return location.isValid(); }
};

// Finds the best matching testbench for `moduleName`.
//
// Checks `rtlFiles` first, then scans `extraSearchDirs` (skipping build/hidden
// directories, up to a bounded depth). Prefers a SystemVerilog/Verilog
// `module <tb>` declaration (giving the exact declaration line), falling back
// to filename matches for `.sv`, `.v`, `.cpp`, `.cc`, and `.py` testbenches.
TestbenchMatch findTestbenchForModule(const std::string& moduleName,
                                      const std::vector<std::string>& rtlFiles,
                                      const std::vector<std::string>& extraSearchDirs = {});

// Finds testbenches for `diagram.topModule` (listed first, with
// `isTopLevel = true`) and for every distinct internal module block in
// `diagram` that has a testbench on disk. Automatically includes nearby
// directories derived from each block's linked `source.file`.
std::vector<TestbenchMatch> findTestbenchesForDiagram(
    const Diagram& diagram,
    const std::vector<std::string>& rtlFiles,
    const std::vector<std::string>& extraSearchDirs = {});

// Returns search directories derived from a linked RTL file path (its folder
// and, when inside an RTL subtree such as `rtl/` or `rtl/units/`, the parent
// module/project directory so sibling `tb/` or `sim/` folders are found).
std::vector<std::string> deriveSearchDirsFromSource(const std::string& sourceFilePath);

} // namespace circus
