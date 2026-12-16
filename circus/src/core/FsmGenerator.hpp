#pragma once

// =============================================================================
// FsmGenerator.hpp - SystemVerilog FSM codegen, validation, layout & 3-block HDL
// =============================================================================
// Pure C++20 engine (zero Qt dependencies) that turns an FsmSpec attached to a
// DiagramBlock into:
//   1. Clean, latch-free 3-process SystemVerilog-2012 (state enum, always_ff
//      state register, always_comb next-state logic, always_comb output logic).
//   2. Static FSM validation diagnostics (empty/duplicate states, dangling
//      transitions, unreachable states, shadowed unconditional edges).
//   3. A matching EnumDef for VCD simulation decoding & live state highlighting.
//   4. The canonical 3-block HDL Diagram (`next_state_logic` -> `FF` ->
//      `output_logic`) matching standard textbook & RTL block diagrams.
// =============================================================================

#include "core/Types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace circus {

struct FsmDiagnostic {
    FindingSeverity severity = FindingSeverity::Error;
    std::string     code;
    std::string     message;
    std::string     elementId; // State or transition ID when applicable
};

struct FsmValidationResult {
    bool                       ok = true; // False if any Error diagnostic exists
    std::vector<FsmDiagnostic> diagnostics;
};

// Bit width required to encode all states of `fsm` under `fsm.encoding`.
int fsmStateBitWidth(const FsmSpec& fsm);

// Numeric encoding value of state at 0-based `index` under `fsm.encoding`.
uint64_t fsmStateEncodingValue(const FsmSpec& fsm, size_t index);

// Builds an EnumDef mapping each encoded state value to its state name.
EnumDef fsmStateEnumDef(const FsmSpec& fsm);

// Returns the effective reset state (explicit resetStateId or first state),
// or nullptr if `fsm.states` is empty.
const FsmState* fsmEffectiveResetState(const FsmSpec& fsm);

// Runs static sanity checks on `fsm` (errors and warnings, deterministically ordered).
FsmValidationResult validateFsm(const FsmSpec& fsm);

// Generates a complete standalone SystemVerilog-2012 module for `block`
// (which must have `block.fsm.has_value()`).
// Optional `extraPorts` lets RtlGenerator pass canvas-inferred ports not yet
// listed inside `block.fsm->inputs` / `outputs`.
std::string generateFsmModuleSv(const Diagram& diagram,
                                const DiagramBlock& block,
                                const std::vector<FsmPort>* extraPorts = nullptr);

// Writes a single FSM module `.sv` file directly to `filePath`.
// Returns true on success; sets `errorOut` on failure.
bool writeFsmModuleSvFile(const Diagram& diagram,
                          const DiagramBlock& block,
                          const std::string& filePath,
                          bool overwriteExisting,
                          std::string* errorOut = nullptr);

// Builds the canonical 3-block HDL block diagram for an FSM:
//   Inputs -> next_state_logic -> state_reg (NFF) -> output_logic -> Outputs
//   with state feedback from state_reg to next_state_logic.
Diagram buildFsmThreeBlockDiagram(const Diagram& parentDiagram,
                                  const DiagramBlock& fsmBlock);

// Merges signal wires connected to `fsmBlock` on `parentDiagram` into `fsm`'s
// declared `inputs` and `outputs` without dropping existing entries/defaults.
// Returns the number of newly added ports.
int syncFsmPortsFromDiagram(const Diagram& parentDiagram,
                            const DiagramBlock& fsmBlock,
                            FsmSpec& fsm);

// Arranges `fsm.states` cleanly in scene coordinates using BFS layering from
// the reset state.
void autoLayoutFsmStates(FsmSpec& fsm);

// Creates a clean 2-state starter FSM (IDLE <-> ACTIVE) for newly added FSM blocks.
FsmSpec makeDefaultFsmSpec();

} // namespace circus
