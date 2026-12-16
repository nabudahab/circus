// =============================================================================
// FsmGenerator.cpp - SystemVerilog FSM codegen, validation, layout & 3-block HDL
// =============================================================================

#include "core/FsmGenerator.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace circus {

namespace {

std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string sanitizeIdent(const std::string& raw, const std::string& fallback) {
    const std::string t = trim(raw);
    if (t.empty()) {
        return fallback;
    }
    std::string out;
    out.reserve(t.size());
    for (unsigned char c : t) {
        if (std::isalnum(c) || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) {
        return fallback;
    }
    if (std::isdigit(static_cast<unsigned char>(out[0]))) {
        out.insert(out.begin(), '_');
        out.insert(out.begin(), 's');
    }
    return out;
}

bool isValidSvIdent(const std::string& raw) {
    if (raw.empty()) return false;
    const unsigned char first = static_cast<unsigned char>(raw[0]);
    if (!(std::isalpha(first) || first == '_')) return false;
    for (unsigned char c : raw) {
        if (!(std::isalnum(c) || c == '_')) return false;
    }
    return true;
}

bool isSvReservedKeyword(const std::string& ident) {
    static const std::set<std::string> kKeywords = {
        "always", "always_comb", "always_ff", "always_latch", "and", "assign",
        "begin", "bit", "case", "casex", "casez", "default", "do", "else",
        "end", "endcase", "endfunction", "endinterface", "endmodule", "endpackage",
        "enum", "for", "function", "generate", "if", "import", "initial",
        "inout", "input", "int", "interface", "localparam", "logic", "modport",
        "module", "negedge", "or", "output", "package", "parameter", "posedge",
        "reg", "return", "struct", "typedef", "unique", "var", "void", "while",
        "wire", "state", "next_state"
    };
    return kKeywords.count(ident) > 0;
}

std::string stripPackageQualifier(const std::string& typeName) {
    size_t sep = typeName.rfind("::");
    if (sep == std::string::npos) {
        return typeName;
    }
    return typeName.substr(sep + 2);
}

std::string resolveSignalType(const Diagram& diagram,
                              const std::string& enumType,
                              int width,
                              bool& usesPackageEnum) {
    if (!enumType.empty()) {
        if (const EnumDef* def = diagram.findEnum(enumType)) {
            usesPackageEnum = true;
            return stripPackageQualifier(def->name);
        }
        return enumType;
    }
    const int safeWidth = std::max(1, width);
    if (safeWidth == 1) {
        return "logic";
    }
    return "logic [" + std::to_string(safeWidth - 1) + ":0]";
}

std::string zeroLiteralForType(const Diagram& diagram, const std::string& enumType) {
    if (!enumType.empty()) {
        if (const EnumDef* def = diagram.findEnum(enumType)) {
            return stripPackageQualifier(def->name) + "'('0)";
        }
        return enumType + "'('0)";
    }
    return "'0";
}

// Formats an encoded state value nicely as a SystemVerilog sized literal.
std::string formatEncodingLiteral(FsmEncoding enc, int width, size_t index) {
    const int w = std::max(1, width);
    if (enc == FsmEncoding::OneHot) {
        std::string bits(static_cast<size_t>(w), '0');
        if (index < static_cast<size_t>(w)) {
            bits[static_cast<size_t>(w - 1) - index] = '1';
        }
        return std::to_string(w) + "'b" + bits;
    }
    const uint64_t val = (enc == FsmEncoding::Gray)
        ? (static_cast<uint64_t>(index) ^ (static_cast<uint64_t>(index) >> 1))
        : static_cast<uint64_t>(index);
    if (enc == FsmEncoding::Gray && w <= 16) {
        std::string bits(static_cast<size_t>(w), '0');
        for (int b = 0; b < w; ++b) {
            if ((val >> b) & 1ULL) {
                bits[static_cast<size_t>(w - 1 - b)] = '1';
            }
        }
        return std::to_string(w) + "'b" + bits;
    }
    return std::to_string(w) + "'d" + std::to_string(val);
}

// Checks whether an identifier token appears as a whole word in an SV expression.
bool expressionMentionsIdent(const std::string& expr, const std::string& ident) {
    if (expr.empty() || ident.empty()) return false;
    size_t pos = 0;
    while ((pos = expr.find(ident, pos)) != std::string::npos) {
        const bool leftOk = (pos == 0) ||
            !(std::isalnum(static_cast<unsigned char>(expr[pos - 1])) || expr[pos - 1] == '_');
        const size_t after = pos + ident.size();
        const bool rightOk = (after >= expr.size()) ||
            !(std::isalnum(static_cast<unsigned char>(expr[after])) || expr[after] == '_');
        if (leftOk && rightOk) {
            return true;
        }
        pos += ident.size();
    }
    return false;
}

// Collects all transitions leaving `stateId`, deterministically sorted by (priority, id).
std::vector<const FsmTransition*> outgoingTransitions(const FsmSpec& fsm,
                                                      const std::string& stateId) {
    std::vector<const FsmTransition*> out;
    for (const auto& tr : fsm.transitions) {
        if (tr.fromStateId == stateId) {
            out.push_back(&tr);
        }
    }
    std::sort(out.begin(), out.end(), [](const FsmTransition* a, const FsmTransition* b) {
        if (a->priority != b->priority) return a->priority < b->priority;
        return a->id < b->id;
    });
    return out;
}

std::string stateIdentFor(const FsmState& st, size_t idx) {
    return sanitizeIdent(st.name, "S_" + std::to_string(idx));
}

} // namespace

// -----------------------------------------------------------------------------
// Encoding helpers
// -----------------------------------------------------------------------------

int fsmStateBitWidth(const FsmSpec& fsm) {
    const size_t n = fsm.states.size();
    if (n <= 1) return 1;
    if (fsm.encoding == FsmEncoding::OneHot) {
        return static_cast<int>(n);
    }
    int bits = 0;
    size_t v = n - 1;
    while (v > 0) {
        ++bits;
        v >>= 1;
    }
    return std::max(1, bits);
}

uint64_t fsmStateEncodingValue(const FsmSpec& fsm, size_t index) {
    switch (fsm.encoding) {
        case FsmEncoding::Binary:
            return static_cast<uint64_t>(index);
        case FsmEncoding::OneHot:
            return (index < 64) ? (1ULL << index) : 0ULL;
        case FsmEncoding::Gray:
            return static_cast<uint64_t>(index) ^ (static_cast<uint64_t>(index) >> 1);
    }
    return static_cast<uint64_t>(index);
}

EnumDef fsmStateEnumDef(const FsmSpec& fsm) {
    EnumDef def;
    def.name = sanitizeIdent(fsm.stateTypeName, "state_t");
    def.width = fsmStateBitWidth(fsm);
    for (size_t i = 0; i < fsm.states.size(); ++i) {
        def.values[fsmStateEncodingValue(fsm, i)] = stateIdentFor(fsm.states[i], i);
    }
    return def;
}

const FsmState* fsmEffectiveResetState(const FsmSpec& fsm) {
    if (fsm.states.empty()) return nullptr;
    if (!fsm.resetStateId.empty()) {
        if (const FsmState* s = fsm.findState(fsm.resetStateId)) {
            return s;
        }
    }
    return &fsm.states.front();
}

// -----------------------------------------------------------------------------
// Static validation
// -----------------------------------------------------------------------------

FsmValidationResult validateFsm(const FsmSpec& fsm) {
    FsmValidationResult res;
    auto addDiag = [&](FindingSeverity sev, const std::string& code,
                       const std::string& msg, const std::string& elemId = "") {
        if (sev == FindingSeverity::Error) {
            res.ok = false;
        }
        res.diagnostics.push_back({sev, code, msg, elemId});
    };

    if (fsm.states.empty()) {
        addDiag(FindingSeverity::Error, "empty-fsm",
                "FSM has no states; add at least one state before generating SystemVerilog.");
        return res;
    }

    if (!fsm.resetStateId.empty() && fsm.findState(fsm.resetStateId) == nullptr) {
        addDiag(FindingSeverity::Error, "missing-reset-state",
                "Reset state ID '" + fsm.resetStateId + "' does not match any state.");
    }

    std::set<std::string> seenStateNames;
    std::set<std::string> seenSanitizedStateNames;
    std::set<std::string> stateIds;
    for (size_t i = 0; i < fsm.states.size(); ++i) {
        const auto& st = fsm.states[i];
        stateIds.insert(st.id);
        const std::string trimmed = trim(st.name);
        if (trimmed.empty()) {
            addDiag(FindingSeverity::Error, "empty-state-name",
                    "State '" + st.id + "' has an empty name.", st.id);
        } else {
            if (!isValidSvIdent(trimmed)) {
                addDiag(FindingSeverity::Warning, "nonstandard-state-name",
                        "State name '" + trimmed + "' will be sanitized to a SystemVerilog identifier.",
                        st.id);
            }
            const std::string sanitized = stateIdentFor(st, i);
            if (isSvReservedKeyword(sanitized)) {
                addDiag(FindingSeverity::Error, "reserved-state-name",
                        "State name '" + trimmed + "' conflicts with a SystemVerilog keyword or FSM variable.",
                        st.id);
            }
            if (!seenStateNames.insert(trimmed).second) {
                addDiag(FindingSeverity::Error, "duplicate-state-name",
                        "Duplicate state name '" + trimmed + "'.", st.id);
            } else if (!seenSanitizedStateNames.insert(sanitized).second) {
                addDiag(FindingSeverity::Error, "duplicate-state-name",
                        "State name '" + trimmed + "' collides with another state after sanitizing to '" +
                        sanitized + "'.",
                        st.id);
            }
        }
    }

    // Check duplicate port names.
    std::set<std::string> seenPorts;
    for (const auto& p : fsm.inputs) {
        const std::string n = trim(p.name);
        if (n.empty()) {
            addDiag(FindingSeverity::Error, "empty-port-name", "An FSM input port has an empty name.");
        } else if (!seenPorts.insert(n).second) {
            addDiag(FindingSeverity::Error, "duplicate-port-name",
                    "Duplicate FSM port name '" + n + "'.");
        }
    }
    for (const auto& p : fsm.outputs) {
        const std::string n = trim(p.name);
        if (n.empty()) {
            addDiag(FindingSeverity::Error, "empty-port-name", "An FSM output port has an empty name.");
        } else if (!seenPorts.insert(n).second) {
            addDiag(FindingSeverity::Error, "duplicate-port-name",
                    "Duplicate FSM port name '" + n + "'.");
        }
    }

    // Check transitions.
    for (const auto& tr : fsm.transitions) {
        if (stateIds.count(tr.fromStateId) == 0) {
            addDiag(FindingSeverity::Error, "dangling-transition",
                    "Transition '" + tr.id + "' starts from unknown state '" + tr.fromStateId + "'.",
                    tr.id);
        }
        if (stateIds.count(tr.toStateId) == 0) {
            addDiag(FindingSeverity::Error, "dangling-transition",
                    "Transition '" + tr.id + "' targets unknown state '" + tr.toStateId + "'.",
                    tr.id);
        }
    }

    // Check shadowed transitions after an unconditional edge.
    for (const auto& st : fsm.states) {
        auto outs = outgoingTransitions(fsm, st.id);
        bool sawUnconditional = false;
        for (const FsmTransition* tr : outs) {
            if (sawUnconditional) {
                addDiag(FindingSeverity::Warning, "shadowed-transition",
                        "Transition '" + tr->id + "' from '" + st.name +
                        "' is shadowed by an earlier unconditional transition.",
                        tr->id);
            }
            if (trim(tr->condition).empty()) {
                sawUnconditional = true;
            }
        }
    }

    // Reachability BFS from reset state.
    if (const FsmState* resetSt = fsmEffectiveResetState(fsm)) {
        std::set<std::string> visited;
        std::queue<std::string> q;
        visited.insert(resetSt->id);
        q.push(resetSt->id);
        while (!q.empty()) {
            std::string cur = q.front();
            q.pop();
            for (const auto& tr : fsm.transitions) {
                if (tr.fromStateId == cur && stateIds.count(tr.toStateId) > 0 &&
                    visited.insert(tr.toStateId).second) {
                    q.push(tr.toStateId);
                }
            }
        }
        for (const auto& st : fsm.states) {
            if (visited.count(st.id) == 0) {
                addDiag(FindingSeverity::Warning, "unreachable-state",
                        "State '" + st.name + "' is not reachable from reset state '" +
                        resetSt->name + "'.",
                        st.id);
            }
        }
    }

    return res;
}

// -----------------------------------------------------------------------------
// SystemVerilog-2012 3-process FSM generator
// -----------------------------------------------------------------------------

std::string generateFsmModuleSv(const Diagram& diagram,
                                const DiagramBlock& block,
                                const std::vector<FsmPort>* extraPorts) {
    const std::string modName = sanitizeIdent(block.moduleName, "fsm");
    if (!block.fsm.has_value()) {
        return "// Error: block `" + modName + "` has no FSM specification.\n";
    }
    const FsmSpec& fsm = *block.fsm;

    // Build merged, deduplicated port lists (declared FSM ports first, plus any
    // canvas-inferred extra ports not already declared).
    std::vector<FsmPort> inputs;
    std::vector<FsmPort> outputs;
    std::set<std::string> seenNames;

    const std::string clkName = trim(diagram.clockName);
    const std::string rstName = trim(diagram.resetName);
    if (!clkName.empty()) seenNames.insert(clkName);
    if (!rstName.empty()) seenNames.insert(rstName);

    auto addPort = [&](const FsmPort& raw) {
        FsmPort p = raw;
        p.name = sanitizeIdent(p.name, "");
        if (p.name.empty() || !seenNames.insert(p.name).second) {
            return;
        }
        p.width = std::max(1, p.width);
        if (p.dir == PortDir::Output) {
            outputs.push_back(std::move(p));
        } else {
            p.dir = PortDir::Input;
            inputs.push_back(std::move(p));
        }
    };

    for (const auto& p : fsm.inputs) {
        FsmPort copy = p;
        copy.dir = PortDir::Input;
        addPort(copy);
    }
    for (const auto& p : fsm.outputs) {
        FsmPort copy = p;
        copy.dir = PortDir::Output;
        addPort(copy);
    }
    if (extraPorts != nullptr) {
        for (const auto& p : *extraPorts) {
            addPort(p);
        }
    }

    // Sort inputs and outputs alphabetically for deterministic output.
    auto byName = [](const FsmPort& a, const FsmPort& b) { return a.name < b.name; };
    std::sort(inputs.begin(), inputs.end(), byName);
    std::sort(outputs.begin(), outputs.end(), byName);

    // Resolve port declarations and track package enum usage.
    bool usesPkgEnum = false;
    std::vector<std::string> portLines;
    if (!clkName.empty()) {
        portLines.push_back("input  logic " + clkName);
    }
    if (!rstName.empty()) {
        portLines.push_back("input  logic " + rstName);
    }
    for (const auto& p : inputs) {
        const std::string typeStr = resolveSignalType(diagram, p.enumType, p.width, usesPkgEnum);
        portLines.push_back("input  " + typeStr + " " + p.name);
    }
    for (const auto& p : outputs) {
        const std::string typeStr = resolveSignalType(diagram, p.enumType, p.width, usesPkgEnum);
        portLines.push_back("output " + typeStr + " " + p.name);
    }

    const int stateWidth = fsmStateBitWidth(fsm);
    const std::string stateType = sanitizeIdent(fsm.stateTypeName, "state_t");
    if (fsm.exposeStatePort && seenNames.count("state_o") == 0) {
        const std::string stPortType = (stateWidth == 1)
            ? "logic"
            : ("logic [" + std::to_string(stateWidth - 1) + ":0]");
        portLines.push_back("output " + stPortType + " state_o");
    }

    // Build stable, collision-free state ID -> SV enumerator identifier map.
    std::map<std::string, std::string> stateIdToIdent;
    std::vector<std::pair<std::string, std::string>> enumEntries;
    if (fsm.states.empty()) {
        enumEntries.emplace_back("IDLE", formatEncodingLiteral(fsm.encoding, 1, 0));
    } else {
        std::set<std::string> usedIdents;
        for (size_t i = 0; i < fsm.states.size(); ++i) {
            std::string base = stateIdentFor(fsm.states[i], i);
            if (isSvReservedKeyword(base)) {
                base = "ST_" + base;
            }
            std::string ident = base;
            int suffix = 2;
            while (!usedIdents.insert(ident).second) {
                ident = base + "_" + std::to_string(suffix++);
            }
            stateIdToIdent[fsm.states[i].id] = ident;
            enumEntries.emplace_back(ident, formatEncodingLiteral(fsm.encoding, stateWidth, i));
        }
    }

    std::string resetStateIdent = enumEntries.front().first;
    if (const FsmState* resetSt = fsmEffectiveResetState(fsm)) {
        auto it = stateIdToIdent.find(resetSt->id);
        if (it != stateIdToIdent.end()) {
            resetStateIdent = it->second;
        }
    }

    std::ostringstream sv;
    sv << "// Generated by Circus FSM Generator for `" << modName << "`\n";
    sv << "// Encoding: " << fsmEncodingToString(fsm.encoding)
       << " | Reset: " << fsmResetKindToString(fsm.resetKind)
       << (diagram.resetActiveLow ? " active-low" : " active-high")
       << " | States: " << fsm.states.size() << "\n";
    sv << "module " << modName;
    if (usesPkgEnum && !diagram.enums.empty()) {
        sv << "\n  import " << diagram.topModule << "_pkg::*;\n";
    } else {
        sv << " ";
    }

    if (!portLines.empty()) {
        sv << "(\n";
        for (size_t i = 0; i < portLines.size(); ++i) {
            sv << "  " << portLines[i];
            if (i + 1 < portLines.size()) sv << ",";
            sv << "\n";
        }
        sv << ");\n\n";
    } else {
        sv << ";\n\n";
    }

    // -------------------------------------------------------------------------
    // State encoding enum
    // -------------------------------------------------------------------------
    sv << "  typedef enum logic ";
    if (stateWidth > 1) {
        sv << "[" << (stateWidth - 1) << ":0] ";
    }
    sv << "{\n";
    for (size_t i = 0; i < enumEntries.size(); ++i) {
        sv << "    " << enumEntries[i].first << " = " << enumEntries[i].second;
        if (i + 1 < enumEntries.size()) sv << ",";
        sv << "\n";
    }
    sv << "  } " << stateType << ";\n\n";

    sv << "  " << stateType << " state, next_state;\n";
    if (fsm.exposeStatePort && seenNames.count("state_o") == 0) {
        sv << "  assign state_o = state;\n";
    }
    sv << "\n";

    // -------------------------------------------------------------------------
    // 1. State Register (`always_ff`)
    // -------------------------------------------------------------------------
    sv << "  // -------------------------------------------------------------------------\n";
    sv << "  // 1. State Register\n";
    sv << "  // -------------------------------------------------------------------------\n";
    if (!clkName.empty()) {
        if (!rstName.empty() && fsm.resetKind == FsmResetKind::Async) {
            sv << "  always_ff @(posedge " << clkName << ", "
               << (diagram.resetActiveLow ? "negedge " : "posedge ") << rstName
               << ") begin : state_reg\n";
        } else {
            sv << "  always_ff @(posedge " << clkName << ") begin : state_reg\n";
        }
        if (!rstName.empty()) {
            sv << "    if (" << (diagram.resetActiveLow ? "!" : "") << rstName << ") begin\n";
            sv << "      state <= " << resetStateIdent << ";\n";
            sv << "    end else begin\n";
            sv << "      state <= next_state;\n";
            sv << "    end\n";
        } else {
            sv << "    state <= next_state;\n";
        }
        sv << "  end\n\n";
    } else {
        sv << "  initial state = " << resetStateIdent << ";\n\n";
    }

    // -------------------------------------------------------------------------
    // 2. Next-State Logic (`always_comb`)
    // -------------------------------------------------------------------------
    sv << "  // -------------------------------------------------------------------------\n";
    sv << "  // 2. Next-State Logic\n";
    sv << "  // -------------------------------------------------------------------------\n";
    sv << "  always_comb begin : next_state_logic\n";
    sv << "    next_state = state;\n";
    sv << "    unique case (state)\n";

    for (const auto& st : fsm.states) {
        const std::string stIdent = stateIdToIdent[st.id];
        const auto outs = outgoingTransitions(fsm, st.id);
        sv << "      " << stIdent << ": begin\n";
        if (outs.empty()) {
            sv << "        next_state = " << stIdent << ";\n";
        } else {
            bool firstBranch = true;
            bool closedByUncond = false;
            for (const FsmTransition* tr : outs) {
                if (closedByUncond) {
                    break;
                }
                auto targetIt = stateIdToIdent.find(tr->toStateId);
                if (targetIt == stateIdToIdent.end()) {
                    continue;
                }
                const std::string targetIdent = targetIt->second;
                const std::string cond = trim(tr->condition);

                if (cond.empty()) {
                    if (firstBranch) {
                        sv << "        next_state = " << targetIdent << ";\n";
                    } else {
                        sv << "        end else begin\n";
                        sv << "          next_state = " << targetIdent << ";\n";
                        sv << "        end\n";
                    }
                    closedByUncond = true;
                    firstBranch = false;
                } else {
                    if (firstBranch) {
                        sv << "        if (" << cond << ") begin\n";
                        sv << "          next_state = " << targetIdent << ";\n";
                        firstBranch = false;
                    } else {
                        sv << "        end else if (" << cond << ") begin\n";
                        sv << "          next_state = " << targetIdent << ";\n";
                    }
                }
            }
            if (!firstBranch && !closedByUncond) {
                sv << "        end\n";
            }
        }
        sv << "      end\n";
    }

    sv << "      default: begin\n";
    sv << "        next_state = " << resetStateIdent << ";\n";
    sv << "      end\n";
    sv << "    endcase\n";
    sv << "  end\n\n";

    // -------------------------------------------------------------------------
    // 3. Output Logic (`always_comb`)
    // -------------------------------------------------------------------------
    sv << "  // -------------------------------------------------------------------------\n";
    sv << "  // 3. Output Logic\n";
    sv << "  // -------------------------------------------------------------------------\n";
    sv << "  always_comb begin : output_logic\n";

    // Latch-free defaults for every declared output port.
    for (const auto& p : outputs) {
        const std::string defVal = trim(p.defaultValue).empty()
            ? zeroLiteralForType(diagram, p.enumType)
            : trim(p.defaultValue);
        sv << "    " << p.name << " = " << defVal << ";\n";
    }

    bool anyStateOutputs = false;
    for (const auto& st : fsm.states) {
        if (!st.outputs.empty()) {
            anyStateOutputs = true;
            break;
        }
        for (const FsmTransition* tr : outgoingTransitions(fsm, st.id)) {
            if (!tr->mealyOutputs.empty()) {
                anyStateOutputs = true;
                break;
            }
        }
        if (anyStateOutputs) break;
    }

    if (anyStateOutputs && !fsm.states.empty()) {
        sv << "\n    unique case (state)\n";
        for (const auto& st : fsm.states) {
            const auto outs = outgoingTransitions(fsm, st.id);
            bool hasTransMealy = false;
            for (const FsmTransition* tr : outs) {
                if (!tr->mealyOutputs.empty()) {
                    hasTransMealy = true;
                    break;
                }
            }
            if (st.outputs.empty() && !hasTransMealy) {
                continue;
            }

            sv << "      " << stateIdToIdent[st.id] << ": begin\n";
            // Emit state-level Moore and conditional Mealy assignments.
            for (const auto& oa : st.outputs) {
                const std::string sig = trim(oa.signal);
                const std::string val = trim(oa.value);
                const std::string cond = trim(oa.condition);
                if (sig.empty() || val.empty()) continue;
                if (cond.empty()) {
                    sv << "        " << sig << " = " << val << ";\n";
                } else {
                    sv << "        if (" << cond << ") begin\n";
                    sv << "          " << sig << " = " << val << ";\n";
                    sv << "        end\n";
                }
            }

            // Emit transition-level Mealy outputs respecting transition priority.
            if (hasTransMealy) {
                bool firstBranch = true;
                bool closedByUncond = false;
                for (const FsmTransition* tr : outs) {
                    if (closedByUncond) break;
                    const std::string cond = trim(tr->condition);
                    if (cond.empty()) {
                        if (!tr->mealyOutputs.empty()) {
                            if (firstBranch) {
                                for (const auto& oa : tr->mealyOutputs) {
                                    const std::string sig = trim(oa.signal);
                                    const std::string val = trim(oa.value);
                                    if (!sig.empty() && !val.empty()) {
                                        sv << "        " << sig << " = " << val << ";\n";
                                    }
                                }
                            } else {
                                sv << "        end else begin\n";
                                for (const auto& oa : tr->mealyOutputs) {
                                    const std::string sig = trim(oa.signal);
                                    const std::string val = trim(oa.value);
                                    if (!sig.empty() && !val.empty()) {
                                        sv << "          " << sig << " = " << val << ";\n";
                                    }
                                }
                                sv << "        end\n";
                            }
                        } else if (!firstBranch) {
                            sv << "        end\n";
                        }
                        closedByUncond = true;
                        firstBranch = false;
                    } else {
                        if (firstBranch) {
                            sv << "        if (" << cond << ") begin\n";
                            firstBranch = false;
                        } else {
                            sv << "        end else if (" << cond << ") begin\n";
                        }
                        if (tr->mealyOutputs.empty()) {
                            sv << "          // no Mealy outputs on this branch\n";
                        } else {
                            for (const auto& oa : tr->mealyOutputs) {
                                const std::string sig = trim(oa.signal);
                                const std::string val = trim(oa.value);
                                if (!sig.empty() && !val.empty()) {
                                    sv << "          " << sig << " = " << val << ";\n";
                                }
                            }
                        }
                    }
                }
                if (!firstBranch && !closedByUncond) {
                    sv << "        end\n";
                }
            }

            sv << "      end\n";
        }
        sv << "      default: ;\n";
        sv << "    endcase\n";
    }

    sv << "  end\n\n";
    sv << "endmodule\n";
    return sv.str();
}

bool writeFsmModuleSvFile(const Diagram& diagram,
                          const DiagramBlock& block,
                          const std::string& filePath,
                          bool overwriteExisting,
                          std::string* errorOut) {
    namespace fs = std::filesystem;
    const fs::path outPath(filePath);
    std::error_code existsEc;
    if (fs::is_directory(outPath, existsEc)) {
        if (errorOut) {
            *errorOut = "Target path is a directory: " + filePath;
        }
        return false;
    }
    if (!overwriteExisting && fs::exists(outPath, existsEc)) {
        if (errorOut) {
            *errorOut = "File already exists: " + filePath;
        }
        return false;
    }
    if (outPath.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(outPath.parent_path(), ec);
        if (ec) {
            if (errorOut) {
                *errorOut = "Failed to create directory: " + ec.message();
            }
            return false;
        }
    }
    const std::string sv = generateFsmModuleSv(diagram, block);
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (errorOut) {
            *errorOut = "Failed to open '" + filePath + "' for writing";
        }
        return false;
    }
    out << sv;
    out.flush();
    if (!out.good()) {
        if (errorOut) {
            *errorOut = "Failed while writing '" + filePath + "'";
        }
        return false;
    }
    return true;
}

// -----------------------------------------------------------------------------
// Canonical 3-Block HDL Diagram Builder
// -----------------------------------------------------------------------------

Diagram buildFsmThreeBlockDiagram(const Diagram& parentDiagram,
                                  const DiagramBlock& fsmBlock) {
    Diagram d;
    d.topModule      = fsmBlock.moduleName.empty() ? "fsm" : fsmBlock.moduleName;
    d.clockName      = parentDiagram.clockName;
    d.resetName      = parentDiagram.resetName;
    d.resetActiveLow = parentDiagram.resetActiveLow;
    d.enums          = parentDiagram.enums;

    if (!fsmBlock.fsm.has_value()) {
        return d;
    }
    const FsmSpec& fsm = *fsmBlock.fsm;
    const EnumDef stateEnum = fsmStateEnumDef(fsm);
    d.enums.push_back(stateEnum);

    const int stateWidth = fsmStateBitWidth(fsm);

    // Core 3 blocks positioned cleanly left-to-right (matching standard FSM HDL schematic).
    DiagramBlock nsBlk;
    nsBlk.id           = "b_next_state";
    nsBlk.kind         = BlockKind::Module;
    nsBlk.moduleName   = "always_comb";
    nsBlk.instanceName = "next_state_logic";
    nsBlk.shape        = BlockShape::Rectangle;
    nsBlk.description  = "Next-state combinational logic";
    nsBlk.x            = 260.0;
    nsBlk.y            = 160.0;
    nsBlk.w            = 180.0;
    nsBlk.h            = 120.0;
    nsBlk.source       = fsmBlock.source;

    DiagramBlock ffBlk;
    ffBlk.id           = "b_state_reg";
    ffBlk.kind         = BlockKind::Module;
    ffBlk.moduleName   = "always_ff";
    ffBlk.instanceName = std::to_string(stateWidth) + "FF (state_reg)";
    ffBlk.shape        = BlockShape::FlipFlop;
    ffBlk.description  = fsmResetKindToString(fsm.resetKind) +
                         (d.resetActiveLow ? " active-low reset" : " active-high reset");
    ffBlk.x            = 560.0;
    ffBlk.y            = 110.0;
    ffBlk.w            = 150.0;
    ffBlk.h            = 220.0;
    ffBlk.source       = fsmBlock.source;

    DiagramBlock outBlk;
    outBlk.id           = "b_output_logic";
    outBlk.kind         = BlockKind::Module;
    outBlk.moduleName   = "always_comb";
    outBlk.instanceName = "output_logic";
    outBlk.shape        = BlockShape::Rectangle;
    outBlk.description  = "Moore / Mealy output decoder";
    outBlk.x            = 840.0;
    outBlk.y            = 160.0;
    outBlk.w            = 180.0;
    outBlk.h            = 120.0;
    outBlk.source       = fsmBlock.source;

    d.blocks.push_back(nsBlk);
    d.blocks.push_back(ffBlk);
    d.blocks.push_back(outBlk);

    int wireCounter = 1;
    auto nextWireId = [&]() { return "w_" + std::to_string(wireCounter++); };

    // Determine which inputs are also referenced in Mealy output expressions.
    auto inputUsedInOutputs = [&](const std::string& name) {
        for (const auto& st : fsm.states) {
            for (const auto& oa : st.outputs) {
                if (expressionMentionsIdent(oa.condition, name) ||
                    expressionMentionsIdent(oa.value, name)) {
                    return true;
                }
            }
        }
        for (const auto& tr : fsm.transitions) {
            if (!tr.mealyOutputs.empty() && expressionMentionsIdent(tr.condition, name)) {
                return true;
            }
            for (const auto& oa : tr.mealyOutputs) {
                if (expressionMentionsIdent(oa.value, name)) {
                    return true;
                }
            }
        }
        return false;
    };

    // Left column: input pins.
    const double inSpacing = 54.0;
    const double inStartY = 220.0 - (std::max<size_t>(1, fsm.inputs.size()) - 1) * inSpacing / 2.0;
    for (size_t i = 0; i < fsm.inputs.size(); ++i) {
        const auto& p = fsm.inputs[i];
        DiagramBlock pin;
        pin.id           = "in_" + sanitizeIdent(p.name, std::to_string(i));
        pin.kind         = BlockKind::InputPin;
        pin.instanceName = p.name;
        pin.width        = std::max(1, p.width);
        pin.enumType     = p.enumType;
        pin.x            = 20.0;
        pin.y            = inStartY + static_cast<double>(i) * inSpacing - 18.0;
        pin.w            = 130.0;
        pin.h            = 36.0;
        d.blocks.push_back(pin);

        DiagramWire w;
        w.id            = nextWireId();
        w.sourceBlockId = pin.id;
        w.targetBlockId = nsBlk.id;
        w.targetPort    = p.name;
        w.signalName    = p.name;
        w.width         = pin.width;
        w.enumType      = p.enumType;
        w.pinned        = true;
        d.wires.push_back(std::move(w));

        if (inputUsedInOutputs(p.name)) {
            DiagramWire wm;
            wm.id            = nextWireId();
            wm.sourceBlockId = pin.id;
            wm.targetBlockId = outBlk.id;
            wm.targetPort    = p.name;
            wm.signalName    = p.name;
            wm.width         = pin.width;
            wm.enumType      = p.enumType;
            d.wires.push_back(std::move(wm));
        }
    }

    // Internal canonical FSM wires: next_state, state (feedback), state (to output logic).
    {
        DiagramWire wNs;
        wNs.id            = nextWireId();
        wNs.sourceBlockId = nsBlk.id;
        wNs.targetBlockId = ffBlk.id;
        wNs.sourcePort    = "next_state";
        wNs.targetPort    = "d";
        wNs.signalName    = "next_state";
        wNs.width         = stateWidth;
        wNs.enumType      = stateEnum.name;
        wNs.displayFormat = ValueFormat::Enum;
        wNs.pinned        = true;
        d.wires.push_back(std::move(wNs));

        DiagramWire wFb;
        wFb.id            = nextWireId();
        wFb.sourceBlockId = ffBlk.id;
        wFb.targetBlockId = nsBlk.id;
        wFb.sourcePort    = "q";
        wFb.targetPort    = "state";
        wFb.signalName    = "state";
        wFb.width         = stateWidth;
        wFb.enumType      = stateEnum.name;
        wFb.displayFormat = ValueFormat::Enum;
        wFb.pinned        = true;
        d.wires.push_back(std::move(wFb));

        DiagramWire wOut;
        wOut.id            = nextWireId();
        wOut.sourceBlockId = ffBlk.id;
        wOut.targetBlockId = outBlk.id;
        wOut.sourcePort    = "q";
        wOut.targetPort    = "state";
        wOut.signalName    = "state";
        wOut.width         = stateWidth;
        wOut.enumType      = stateEnum.name;
        wOut.displayFormat = ValueFormat::Enum;
        wOut.pinned        = true;
        d.wires.push_back(std::move(wOut));
    }

    // Right column: output pins.
    const double outSpacing = 50.0;
    const double outStartY = 220.0 - (std::max<size_t>(1, fsm.outputs.size()) - 1) * outSpacing / 2.0;
    for (size_t i = 0; i < fsm.outputs.size(); ++i) {
        const auto& p = fsm.outputs[i];
        DiagramBlock pin;
        pin.id           = "out_" + sanitizeIdent(p.name, std::to_string(i));
        pin.kind         = BlockKind::OutputPin;
        pin.instanceName = p.name;
        pin.width        = std::max(1, p.width);
        pin.enumType     = p.enumType;
        pin.x            = 1140.0;
        pin.y            = outStartY + static_cast<double>(i) * outSpacing - 18.0;
        pin.w            = 130.0;
        pin.h            = 36.0;
        d.blocks.push_back(pin);

        DiagramWire w;
        w.id            = nextWireId();
        w.sourceBlockId = outBlk.id;
        w.targetBlockId = pin.id;
        w.sourcePort    = p.name;
        w.signalName    = p.name;
        w.width         = pin.width;
        w.enumType      = p.enumType;
        w.pinned        = true;
        d.wires.push_back(std::move(w));
    }

    return d;
}

// -----------------------------------------------------------------------------
// Parent canvas port synchronization
// -----------------------------------------------------------------------------

int syncFsmPortsFromDiagram(const Diagram& parentDiagram,
                            const DiagramBlock& fsmBlock,
                            FsmSpec& fsm) {
    std::set<std::string> existingIn;
    std::set<std::string> existingOut;
    for (const auto& p : fsm.inputs)  existingIn.insert(p.name);
    for (const auto& p : fsm.outputs) existingOut.insert(p.name);

    int added = 0;
    for (const auto& w : parentDiagram.wires) {
        if (w.kind != WireKind::Signal) continue;

        const DiagramBlock* src = parentDiagram.findBlock(w.sourceBlockId);
        const DiagramBlock* dst = parentDiagram.findBlock(w.targetBlockId);

        int effWidth = std::max(1, w.width);
        std::string effEnum = w.enumType;
        if (src && src->kind == BlockKind::InputPin) {
            if (effWidth == 1 && src->width > 1) effWidth = src->width;
            if (effEnum.empty() && !src->enumType.empty()) effEnum = src->enumType;
        }
        if (dst && dst->kind == BlockKind::OutputPin) {
            if (effWidth == 1 && dst->width > 1) effWidth = dst->width;
            if (effEnum.empty() && !dst->enumType.empty()) effEnum = dst->enumType;
        }

        if (w.targetBlockId == fsmBlock.id) {
            std::string portName = !w.targetPort.empty() ? w.targetPort : w.signalName;
            portName = sanitizeIdent(portName, "");
            if (!portName.empty() && portName != parentDiagram.clockName &&
                portName != parentDiagram.resetName && existingIn.insert(portName).second) {
                FsmPort p;
                p.name     = portName;
                p.dir      = PortDir::Input;
                p.width    = effWidth;
                p.enumType = effEnum;
                fsm.inputs.push_back(std::move(p));
                ++added;
            }
        }
        if (w.sourceBlockId == fsmBlock.id) {
            std::string portName = !w.sourcePort.empty() ? w.sourcePort : w.signalName;
            portName = sanitizeIdent(portName, "");
            if (!portName.empty() && existingOut.insert(portName).second) {
                FsmPort p;
                p.name     = portName;
                p.dir      = PortDir::Output;
                p.width    = effWidth;
                p.enumType = effEnum;
                fsm.outputs.push_back(std::move(p));
                ++added;
            }
        }
    }
    return added;
}

// -----------------------------------------------------------------------------
// Auto-layout for FSM state circles
// -----------------------------------------------------------------------------

void autoLayoutFsmStates(FsmSpec& fsm) {
    if (fsm.states.empty()) return;

    std::map<std::string, size_t> idToIndex;
    for (size_t i = 0; i < fsm.states.size(); ++i) {
        idToIndex[fsm.states[i].id] = i;
    }

    // BFS layering from the reset state.
    const FsmState* resetSt = fsmEffectiveResetState(fsm);
    size_t startIdx = 0;
    if (resetSt != nullptr) {
        auto it = idToIndex.find(resetSt->id);
        if (it != idToIndex.end()) startIdx = it->second;
    }

    std::vector<int> layer(fsm.states.size(), -1);
    std::queue<size_t> q;
    layer[startIdx] = 0;
    q.push(startIdx);

    while (!q.empty()) {
        size_t u = q.front();
        q.pop();
        const std::string& uid = fsm.states[u].id;
        for (const auto& tr : fsm.transitions) {
            if (tr.fromStateId != uid) continue;
            auto it = idToIndex.find(tr.toStateId);
            if (it == idToIndex.end()) continue;
            if (layer[it->second] < 0) {
                layer[it->second] = layer[u] + 1;
                q.push(it->second);
            }
        }
    }

    int maxLayer = 0;
    for (int l : layer) {
        if (l > maxLayer) maxLayer = l;
    }
    // Place disconnected states in an extra column to the right.
    for (int& l : layer) {
        if (l < 0) {
            l = maxLayer + 1;
        }
    }

    std::map<int, std::vector<size_t>> columns;
    for (size_t i = 0; i < fsm.states.size(); ++i) {
        columns[layer[i]].push_back(i);
    }

    const double colSpacing = 240.0;
    const double rowSpacing = 200.0;
    for (const auto& [col, indices] : columns) {
        const double x = static_cast<double>(col) * colSpacing;
        const double totalH = static_cast<double>(indices.size() - 1) * rowSpacing;
        for (size_t r = 0; r < indices.size(); ++r) {
            FsmState& st = fsm.states[indices[r]];
            st.x = x;
            st.y = static_cast<double>(r) * rowSpacing - totalH / 2.0;
        }
    }

    // Reset manual control offsets so freshly laid-out edges route cleanly.
    for (auto& tr : fsm.transitions) {
        tr.ctrlOffsetX = 0.0;
        tr.ctrlOffsetY = 0.0;
    }
}

// -----------------------------------------------------------------------------
// Starter FSM template
// -----------------------------------------------------------------------------

FsmSpec makeDefaultFsmSpec() {
    FsmSpec fsm;
    fsm.stateTypeName       = "state_t";
    fsm.encoding            = FsmEncoding::Binary;
    fsm.resetKind           = FsmResetKind::Async;
    fsm.exposeStatePort     = false;
    fsm.showOutputsOnStates = true;
    fsm.resetStateId        = "st_idle";

    fsm.inputs.push_back({"start", PortDir::Input, 1, "", ""});
    fsm.inputs.push_back({"done",  PortDir::Input, 1, "", ""});
    fsm.outputs.push_back({"busy", PortDir::Output, 1, "", "1'b0"});

    FsmState idle;
    idle.id     = "st_idle";
    idle.name   = "IDLE";
    idle.x      = -130.0;
    idle.y      = 0.0;
    idle.radius = 56.0;
    idle.outputs.push_back({"busy", "1'b0", ""});

    FsmState active;
    active.id     = "st_active";
    active.name   = "ACTIVE";
    active.color  = "#1e3a2f";
    active.x      = 130.0;
    active.y      = 0.0;
    active.radius = 56.0;
    active.outputs.push_back({"busy", "1'b1", ""});

    fsm.states.push_back(std::move(idle));
    fsm.states.push_back(std::move(active));

    FsmTransition t1;
    t1.id          = "tr_1";
    t1.fromStateId = "st_idle";
    t1.toStateId   = "st_active";
    t1.condition   = "start";
    t1.priority    = 0;

    FsmTransition t2;
    t2.id          = "tr_2";
    t2.fromStateId = "st_active";
    t2.toStateId   = "st_idle";
    t2.condition   = "done";
    t2.priority    = 0;

    fsm.transitions.push_back(std::move(t1));
    fsm.transitions.push_back(std::move(t2));
    return fsm;
}

} // namespace circus
