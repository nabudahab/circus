#pragma once

// =============================================================================
// SlangFrontend.hpp - Elaborates SystemVerilog via `slang --ast-json`
// =============================================================================
// Runs the installed `slang` binary to parse and elaborate SystemVerilog files
// into an RtlDesign struct (modules, instances, ports, interface bindings,
// enum definitions, and exact file:line locations).
//
// Also includes `diagramFromRtl()`, which turns an elaborated RtlDesign into
// an editable, auto-laid-out Diagram (Requirement #2).
// =============================================================================

#include "core/Types.hpp"
#include <string>
#include <vector>

namespace circus {

struct ElaborateOptions {
    std::string              topModule;     // Optional; if empty, slang auto-detects top
    std::vector<std::string> sourceFiles;   // .sv / .v files to elaborate
    std::vector<std::string> includeDirs;   // Optional -I include directories
    std::string              slangBinary = "slang";
};

struct ElaborateResult {
    bool        ok = false;
    bool        slangMissing = false; // slang itself could not be started
    RtlDesign   design;
    std::string diagnostics; // Stderr / error message from slang when ok == false
};

// Runs `slang` on the given SystemVerilog files and converts the AST JSON
// into our clean RtlDesign struct.
ElaborateResult elaborateRtlWithSlang(const ElaborateOptions& options);

// Builds a clean, auto-laid-out block Diagram from an elaborated RtlDesign.
// Every submodule becomes a Module block, top-level ports (except clock/reset)
// become InputPin/OutputPin blocks, and inter-module nets/interfaces become wires.
Diagram diagramFromRtl(const RtlDesign& design,
                       const std::string& topModuleName = "");

} // namespace circus
