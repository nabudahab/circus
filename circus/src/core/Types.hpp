#pragma once

// =============================================================================
// Types.hpp - Shared domain data structures for Circus
// =============================================================================
// Everything in Circus revolves around a few plain C++ structs:
//
//   1. SourceLocation  - File path + 1-based line number (so clicking a module
//                        in the diagram can jump straight into VS Code / Zed).
//   2. EnumDef         - A SystemVerilog `enum` mapping integer values to names
//                        (e.g., 0 -> "ADD", 1 -> "SUB").
//   3. InterfaceDef    - A SystemVerilog `interface` with typed signals and
//                        two modports (e.g., initiator / target).
//   4. Diagram         - The human-drawn (or RTL-imported) block diagram:
//                        top-level pins, module instances, wires, interfaces,
//                        and enum definitions.
//   5. RtlDesign       - What `slang` elaborated from the real SystemVerilog
//                        files on disk.
//   6. Finding         - A static mismatch between Diagram and RtlDesign.
//   7. ValueFormat     - How a wire displays its live waveform value
//                        (Auto/Enum, Hex, Binary, Unsigned Decimal, Signed).
// =============================================================================

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace circus {

// Points to a specific file and 1-based line number in SystemVerilog source.
struct SourceLocation {
    std::string file;
    int         line = 0;

    bool isValid() const { return !file.empty() && line > 0; }
};

// Port signal direction in SystemVerilog.
enum class PortDir {
    Input,
    Output,
    Inout
};

// Converts PortDir to SystemVerilog keyword ("input", "output", "inout").
inline std::string portDirToString(PortDir dir) {
    switch (dir) {
        case PortDir::Input:  return "input";
        case PortDir::Output: return "output";
        case PortDir::Inout:  return "inout";
    }
    return "input";
}

// Display radix / interpretation for live wire values during simulation replay.
enum class ValueFormat {
    Auto,            // Uses Enum name if wire has an enumType, else Hex
    Enum,            // Explicitly decode using mapped EnumDef (falls back to Hex)
    Hex,             // e.g. 0x0A or 4'hA
    Binary,          // e.g. 4'b1010
    UnsignedDecimal, // e.g. 10
    SignedDecimal    // e.g. -6 (two's complement)
};

// A SystemVerilog enum type (extracted from slang or defined by the user).
// Example: typedef enum logic [3:0] { ALU_ADD = 0, ALU_SUB = 1 } alu_op_t;
struct EnumDef {
    std::string                name;       // Short or qualified name, e.g. "alu_op_t"
    std::string                packageName;// Optional package, e.g. "alu_ops_pkg"
    int                        width = 1;  // Bit width of the underlying logic vector
    std::map<uint64_t, std::string> values;// Numeric value -> enumerator name ("ADD")
    SourceLocation             location;   // Where the enum is declared in RTL

    // Returns the enum member name for `val`, or std::nullopt if unmapped.
    std::optional<std::string> lookup(uint64_t val) const {
        auto it = values.find(val);
        if (it != values.end()) {
            return it->second;
        }
        return std::nullopt;
    }
};

// One signal inside a SystemVerilog `interface`.
struct InterfaceSignal {
    std::string name;      // e.g. "valid", "ready", "data"
    PortDir     dir = PortDir::Output; // Direction from the initiator's perspective
    int         width = 1; // Bit width (>= 1)
    std::string enumType;  // Optional enum type name (empty if plain logic)
};

// A SystemVerilog `interface ... endinterface` with two complementary modports.
struct InterfaceDef {
    std::string                  name;           // e.g. "stream"
    std::string                  clock = "clk";
    std::string                  reset = "rst_n";
    std::string                  initiatorModport = "initiator";
    std::string                  targetModport    = "target";
    std::vector<InterfaceSignal> signals;
    SourceLocation               location;
};

// A block on the diagram canvas: either a submodule instance or a top-level pin.
enum class BlockKind {
    Module,    // Submodule instance inside the top module (e.g. `alu u_alu`)
    InputPin,  // Top-level input port of the design
    OutputPin  // Top-level output port of the design
};

// Visual silhouette for a Module block on the canvas. Purely visual — never
// alters RTL generation, elaboration, or mismatch checking.
enum class BlockShape {
    Rectangle, // Default rounded module card
    Alu,       // Classic V-notched ALU trapezoid
    Mux,       // Trapezoid multiplexer
    Control,   // Chamfered/octagonal control or decoder unit
    RegFile,   // Register file / memory bank card with slot lines
    FlipFlop,  // Register / flip-flop with bottom clock triangle notch
    CustomSvg  // Vector silhouette loaded from a user-supplied .svg file
};

inline std::string blockShapeToString(BlockShape shape) {
    switch (shape) {
        case BlockShape::Rectangle: return "rectangle";
        case BlockShape::Alu:       return "alu";
        case BlockShape::Mux:       return "mux";
        case BlockShape::Control:   return "control";
        case BlockShape::RegFile:   return "regfile";
        case BlockShape::FlipFlop:  return "flipflop";
        case BlockShape::CustomSvg: return "custom_svg";
    }
    return "rectangle";
}

inline BlockShape blockShapeFromString(const std::string& s) {
    if (s == "alu")        return BlockShape::Alu;
    if (s == "mux")        return BlockShape::Mux;
    if (s == "control")    return BlockShape::Control;
    if (s == "regfile")    return BlockShape::RegFile;
    if (s == "flipflop")   return BlockShape::FlipFlop;
    if (s == "custom_svg") return BlockShape::CustomSvg;
    return BlockShape::Rectangle;
}

// =============================================================================
// Finite State Machine (FSM) model attached to a Module block
// =============================================================================

enum class FsmEncoding {
    Binary, // Compact binary encoding (ceil(log2(N)) bits)
    OneHot, // One-hot encoding (N bits, 1 << i)
    Gray    // Gray code encoding (ceil(log2(N)) bits, i ^ (i >> 1))
};

inline std::string fsmEncodingToString(FsmEncoding enc) {
    switch (enc) {
        case FsmEncoding::Binary: return "binary";
        case FsmEncoding::OneHot: return "one_hot";
        case FsmEncoding::Gray:   return "gray";
    }
    return "binary";
}

inline FsmEncoding fsmEncodingFromString(const std::string& s) {
    if (s == "one_hot" || s == "onehot") return FsmEncoding::OneHot;
    if (s == "gray")                     return FsmEncoding::Gray;
    return FsmEncoding::Binary;
}

enum class FsmResetKind {
    Async, // always_ff @(posedge clk, negedge rst_n) / (posedge clk, posedge rst)
    Sync   // always_ff @(posedge clk)
};

inline std::string fsmResetKindToString(FsmResetKind kind) {
    switch (kind) {
        case FsmResetKind::Async: return "async";
        case FsmResetKind::Sync:  return "sync";
    }
    return "async";
}

inline FsmResetKind fsmResetKindFromString(const std::string& s) {
    if (s == "sync") return FsmResetKind::Sync;
    return FsmResetKind::Async;
}

// An input or output port declared on an FSM module.
struct FsmPort {
    std::string name;         // Signal/port identifier (e.g. "dr", "dwait")
    PortDir     dir = PortDir::Input;
    int         width = 1;    // Bit width (>= 1)
    std::string enumType;     // Optional enum type name
    std::string defaultValue; // For outputs: default expression at top of output logic (empty -> '0)
};

// One output assignment inside a state or on a transition.
// Empty `condition` = Moore assignment; non-empty `condition` = Mealy `if (<condition>)`.
struct FsmOutputAssign {
    std::string signal;    // Output signal or indexed/member LHS (e.g. "dwait", "dwait[owner]")
    std::string value;     // SystemVerilog RHS expression (e.g. "1'b1", "4'd3")
    std::string condition; // Optional guard expression for conditional (Mealy) outputs
};

// One state circle in an FSM state transition diagram.
struct FsmState {
    std::string                  id;            // Stable unique ID (e.g. "st_idle")
    std::string                  name;          // SystemVerilog enumerator name (e.g. "IDLE")
    std::string                  color;         // Optional hex color tint (empty = theme default)
    double                       x = 0.0;       // Canvas center X
    double                       y = 0.0;       // Canvas center Y
    double                       radius = 52.0; // Circle radius in scene coordinates
    std::vector<FsmOutputAssign> outputs;       // Moore & conditional Mealy outputs
};

// One directed transition edge between states (fromStateId may equal toStateId).
struct FsmTransition {
    std::string                  id;            // Stable unique ID (e.g. "tr_1")
    std::string                  fromStateId;   // Source state ID
    std::string                  toStateId;     // Target state ID
    std::string                  condition;     // SV boolean expression (empty = unconditional)
    int                          priority = 0;  // Lower number evaluated first in if / else if
    double                       ctrlOffsetX = 0.0; // Manual curve control offset from midpoint
    double                       ctrlOffsetY = 0.0;
    std::vector<FsmOutputAssign> mealyOutputs;  // Optional Mealy outputs asserted on this transition
};

// Complete specification for a standalone FSM module attached to a DiagramBlock.
struct FsmSpec {
    std::string                stateTypeName = "state_t";
    FsmEncoding                encoding = FsmEncoding::Binary;
    FsmResetKind               resetKind = FsmResetKind::Async;
    bool                       exposeStatePort = false;    // Optional `output logic [...] state_o`
    bool                       showOutputsOnStates = true; // Visual toggle (equations inside circles)
    std::string                resetStateId;               // ID of reset state (falls back to first)
    std::vector<FsmPort>       inputs;
    std::vector<FsmPort>       outputs;
    std::vector<FsmState>      states;
    std::vector<FsmTransition> transitions;

    const FsmState* findState(const std::string& id) const {
        for (const auto& s : states) {
            if (s.id == id) return &s;
        }
        return nullptr;
    }

    FsmState* findState(const std::string& id) {
        for (auto& s : states) {
            if (s.id == id) return &s;
        }
        return nullptr;
    }

    const FsmTransition* findTransition(const std::string& id) const {
        for (const auto& t : transitions) {
            if (t.id == id) return &t;
        }
        return nullptr;
    }

    FsmTransition* findTransition(const std::string& id) {
        for (auto& t : transitions) {
            if (t.id == id) return &t;
        }
        return nullptr;
    }
};

struct DiagramBlock {
    std::string            id;           // Stable unique ID (e.g. "b_alu")
    BlockKind              kind = BlockKind::Module;
    std::string            moduleName;   // Module type name (for Module), e.g. "alu"
    std::string            instanceName; // Instance name (for Module), e.g. "u_alu", or pin name
    int                    width = 1;    // Bit width (for InputPin / OutputPin)
    std::string            enumType;     // Optional enum type name (for pins)
    std::string            description;  // Optional human note shown under the title
    double                 x = 0.0;      // Canvas X coordinate
    double                 y = 0.0;      // Canvas Y coordinate
    double                 w = 180.0;    // Canvas width
    double                 h = 90.0;     // Canvas height
    SourceLocation         source;       // Linked HDL file:line (filled by slang/generator)
    BlockShape             shape = BlockShape::Rectangle; // Visual silhouette (modules)
    std::string            customSvgPath; // Path to .svg when shape == CustomSvg
    std::string            childDiagram;  // Optional path to a nested subdiagram (.circus.json)
    std::optional<FsmSpec> fsm;           // Present when this module is an FSM generator block
};

// Returns true for inline procedural blocks (`always_comb` / `always_ff`)
// drawn inside a module rather than instantiated as separate child modules.
inline bool isInlineProcessBlock(const DiagramBlock& block) {
    return block.kind == BlockKind::Module &&
           (block.moduleName == "always_comb" || block.moduleName == "always_ff");
}

// Returns true when `block` represents an instantiated child module that can
// have its own nested subdiagram.
inline bool isSubmoduleBlock(const DiagramBlock& block) {
    return block.kind == BlockKind::Module && !isInlineProcessBlock(block);
}

// What a wire carries between two blocks on the diagram.
enum class WireKind {
    Signal,    // Plain logic/enum wire of arbitrary bit width
    Interface  // SystemVerilog interface bundle (e.g. `stream`)
};

struct DiagramWire {
    std::string id;            // Stable unique ID (e.g. "w_1")
    std::string sourceBlockId; // Driving block ID (Module or InputPin)
    std::string targetBlockId; // Receiving block ID (Module or OutputPin)
    std::string sourcePort;    // Port name on source module (empty if InputPin)
    std::string targetPort;    // Port name on target module (empty if OutputPin)
    WireKind    kind = WireKind::Signal;
    std::string signalName;    // Top-level net name (or interface instance name)
    std::string interfaceName; // Name of InterfaceDef when kind == Interface
    int         width = 1;     // Bit width when kind == Signal
    std::string enumType;      // Optional EnumDef name (e.g. "alu_op_t")
    ValueFormat displayFormat = ValueFormat::Auto;
    // When true, this wire stays drawn as its own standalone wire on the canvas
    // even when other signals between the same two blocks are grouped together.
    bool        pinned = false;
};

// The complete Circus project & block diagram.
struct Diagram {
    std::string               topModule = "top";
    std::string               clockName = "clk";
    std::string               resetName = "rst_n";
    bool                      resetActiveLow = true;
    // Optional project setup persisted with the diagram so Check Mismatches,
    // Run Verilator, Open Testbench, and VCD replay work out of the box.
    // File/directory entries may be relative to the `.circus.json` folder.
    std::string               elaborationTop; // Top module for slang when topModule has interface ports
    std::string               testbench;      // Top testbench module name for Run Verilator / Open Testbench
    std::string               vcdScope;       // Default VCD hierarchy scope for signal lookups
    std::vector<std::string>  rtlFiles;       // Explicit RTL source files (overrides folder scan when set)
    std::vector<std::string>  simFiles;       // Extra simulation/testbench files (added for Verilator/TB lookup)
    std::vector<std::string>  includeDirs;    // Explicit -I include directories for slang and Verilator
    std::vector<DiagramBlock> blocks;
    std::vector<DiagramWire>  wires;
    std::vector<InterfaceDef> interfaces;
    std::vector<EnumDef>      enums;

    // Convenience lookups (returns nullptr if not found).
    const DiagramBlock* findBlock(const std::string& id) const {
        for (const auto& b : blocks) {
            if (b.id == id) return &b;
        }
        return nullptr;
    }

    const InterfaceDef* findInterface(const std::string& name) const {
        for (const auto& iface : interfaces) {
            if (iface.name == name) return &iface;
        }
        return nullptr;
    }

    const EnumDef* findEnum(const std::string& name) const {
        if (name.empty()) return nullptr;
        for (const auto& e : enums) {
            if (e.name == name) return &e;
            if (!e.packageName.empty() && (e.packageName + "::" + e.name) == name) {
                return &e;
            }
        }
        return nullptr;
    }
};

// =============================================================================
// Elaborated RTL model (populated by SlangFrontend from real SystemVerilog)
// =============================================================================

struct RtlPort {
    std::string    name;
    PortDir        dir = PortDir::Input;
    int            width = 1;
    std::string    typeText;      // Raw slang type string, e.g. "logic[7:0]" or "alu_op_t"
    std::string    enumType;      // Resolved EnumDef name if this port is an enum
    bool           isInterface = false;
    std::string    interfaceName; // e.g. "stream" when isInterface == true
    std::string    modportName;   // e.g. "initiator" or "target"
    SourceLocation location;
};

struct RtlConnection {
    std::string portName;         // Port on the child module instance
    PortDir     dir = PortDir::Input;
    bool        isInterface = false;
    std::string netName;          // Signal or interface instance in parent module
    std::string interfaceName;    // Interface type name (when isInterface == true)
    std::string modportName;      // Modport name (when isInterface == true)
    int         width = 1;
    std::string enumType;
};

struct RtlInstance {
    std::string                instanceName; // e.g. "u_alu"
    std::string                moduleName;   // e.g. "alu"
    bool                       isInterface = false;
    SourceLocation             instLocation; // Where instantiated in top module
    SourceLocation             defLocation;  // Where module itself is declared
    std::vector<RtlConnection> connections;
};

// One signal-level dataflow assignment inside a module body (`assign` or
// `always_*`). Lets DiagramFromRtl trace connections that flow through
// parent-module glue logic or local interface members (e.g. `aluif.op =
// ctif.control.alu_op` or `rfif.write_data[0] = writeback`).
struct RtlAssignment {
    std::string              lhs;       // Target signal, e.g. "aluif.op" or "writeback"
    std::vector<std::string> rhs;       // Source signals read on the RHS (and conditions)
    int                      width = 1; // Bit width of the assignment target
    std::string              enumType;  // Resolved enum type if any (e.g. "aluop_t")
};

// One `always_comb` or `always_ff` block inside a module body.
// Lets DiagramFromRtl represent inline registers and combinational muxes
// (such as `writeback_mux`, `pc_mux`, `alu_port_a`, or a PC register) on the
// diagram alongside submodules, with exact file:line links into the RTL.
struct RtlProcessBlock {
    std::string              name;     // Block label (e.g. "writeback_mux")
    std::string              kind;     // "always_comb" or "always_ff"
    SourceLocation           location; // Exact file:line of the procedural block
    std::vector<std::string> outputs;  // Signals driven inside this block
    std::vector<std::string> inputs;   // Signals read inside this block
};

// Bit width and optional enum type of an internal signal/variable/interface member.
struct RtlSignalInfo {
    int         width = 1;
    std::string enumType;
};

struct RtlModule {
    std::string                         name;
    SourceLocation                      location;
    std::vector<RtlPort>                ports;
    std::vector<RtlInstance>            instances;
    std::vector<RtlAssignment>          assignments; // Continuous `assign` glue
    std::vector<RtlProcessBlock>        processes;   // `always_comb` / `always_ff` blocks
    std::map<std::string, RtlSignalInfo> signalTypes;// Signal name -> width/enumType
};

struct RtlDesign {
    std::string               topModule;
    std::vector<RtlModule>    modules;
    std::vector<InterfaceDef> interfaces;
    std::vector<EnumDef>      enums;

    const RtlModule* findModule(const std::string& name) const {
        for (const auto& m : modules) {
            if (m.name == name) return &m;
        }
        return nullptr;
    }

    const EnumDef* findEnum(const std::string& name) const {
        if (name.empty()) return nullptr;
        for (const auto& e : enums) {
            if (e.name == name) return &e;
            if (!e.packageName.empty() && (e.packageName + "::" + e.name) == name) {
                return &e;
            }
        }
        return nullptr;
    }
};

// =============================================================================
// Static mismatch findings (Diagram vs. elaborated RTL)
// =============================================================================

enum class FindingSeverity {
    Error,
    Warning
};

struct Finding {
    FindingSeverity severity = FindingSeverity::Error;
    std::string     code;       // Short stable key, e.g. "missing-connection"
    std::string     message;    // Human-readable explanation for the Problems panel
    std::string     elementId;  // Optional DiagramBlock or DiagramWire ID to highlight
    SourceLocation  location;   // Optional RTL file:line to jump to
};

} // namespace circus
