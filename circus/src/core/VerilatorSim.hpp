#pragma once

// =============================================================================
// VerilatorSim.hpp - Runs Verilator to compile and simulate a SystemVerilog TB
// =============================================================================
// Requirement #3: Invokes Verilator in `--binary --trace --timing` mode on the
// project's RTL + testbench files, executes the resulting simulation binary,
// and locates the generated `.vcd` waveform file for cycle-by-cycle playback.
// =============================================================================

#include <atomic>
#include <string>
#include <vector>

namespace circus {

struct SimOptions {
    std::string              topTestbench;     // Top testbench module name, e.g. "tb_pipe"
    std::vector<std::string> sourceFiles;      // All RTL + testbench .sv files
    std::vector<std::string> includeDirs;      // Optional -I directories
    std::string              workDir;          // Build & run output directory
    std::string              verilatorBinary = "verilator";
    int                      timeoutSeconds = 120; // 0 = no timeout
    const std::atomic<bool>* cancelRequested = nullptr; // Optional cooperative cancel flag
};

struct SimResult {
    bool        ok = false;
    int         exitCode = -1;
    std::string vcdPath;      // Path to generated .vcd file (if found)
    std::string outputLog;    // Combined compile + simulation stdout/stderr
};

// Compiles the testbench with Verilator and runs the simulation binary.
SimResult runVerilatorSimulation(const SimOptions& options);

} // namespace circus
