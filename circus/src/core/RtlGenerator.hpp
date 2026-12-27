#pragma once

// =============================================================================
// RtlGenerator.hpp - Generates SystemVerilog RTL & testbench from a Diagram
// =============================================================================
// Requirement #1: Given a diagram drawn in Circus, writes:
//   - Any user-defined enum package (`<top>_pkg.sv`) if enums are declared
//   - SystemVerilog `interface ... endinterface` files with modports
//   - Module skeletons with exact ports inferred from diagram wires
//   - Top-level structural module instantiating and wiring everything
//   - A Verilator-ready testbench (`tb_<top>.sv`) that drives clock/reset
//     and dumps `<top>.vcd` for cycle-by-cycle viewing
//
// Safety invariant: by default (`overwriteExisting = false`), never overwrites
// an existing file on disk so hand-written RTL bodies are protected.
// =============================================================================

#include "core/Types.hpp"
#include <string>
#include <vector>

namespace circus {

struct GenerateOptions {
    std::string outputDir;             // Directory where .sv files are written
    bool        generateTestbench = true;
    bool        overwriteExisting = false;
};

struct GenerateResult {
    bool                     ok = false;
    std::vector<std::string> writtenFiles; // Paths written to disk
    std::vector<std::string> skippedFiles; // Existing files preserved untouched
    std::string              error;        // Non-empty when ok == false
};

// Generates SystemVerilog files from `diagram` into `options.outputDir`.
// Also updates `source` file:line fields on a copy if desired via re-elaboration.
GenerateResult generateRtlFromDiagram(const Diagram& diagram,
                                      const GenerateOptions& options);

namespace detail {

// Shares the same write and no-overwrite behavior with standalone FSM export.
enum class SvFileWrite { Written, Exists, Error };
SvFileWrite writeSvFile(const std::string& path, const std::string& content,
                       bool overwriteExisting, std::string& error);

} // namespace detail

} // namespace circus
